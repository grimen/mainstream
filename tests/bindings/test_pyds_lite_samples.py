# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""pyds_lite sample-shape conformance (#385).

Contract sources, in this order:
  * includes/nvdsmeta.h, includes/nvll_osd_struct.h: field names, enum values,
    array sizes, which structs the meta engine owns.
  * deepstream_python_apps probe callbacks (Apache/MIT call sites; public):
    deepstream_test_1/2/3, deepstream_ssd_parser, deepstream_test_4 (older
    user_copyfunc/user_releasefunc form), and the Savant calls listed in
    docs/research/ecosystem/SAVANT-CONTRACT.md §3.
  * pyds API docs: views are pybind11 objects, so writing an attribute that
    does not exist raises AttributeError instead of being silently kept on
    the Python side.

A write only counts if it reaches C memory. Most checks therefore go through
gst_buffer_copy(): the C meta engine deep-copies the batch (nvds_copy_*), and
we read the value back from the COPY. A value kept only in a Python-side
shadow would not survive that.
"""

import ctypes
import gc
import pathlib
import re
import sys

REPO = pathlib.Path(__file__).parents[2]
sys.path.insert(0, str(REPO / "src/bindings"))
import pyds_lite as pyds  # noqa: E402

fails = 0

# includes/nvdsmeta.h
_HDR_MAX_USER_FIELDS = 4
_HDR_MAX_ELEMENTS_IN_DISPLAY_META = 16


def check(cond, msg):
    global fails
    if not cond:
        print(f"FAIL: {msg}", file=sys.stderr)
        fails += 1


def close(a, b, eps=1e-5):
    return abs(float(a) - float(b)) < eps


def run(fn):
    """Run one test; an exception is one failure, not the end of the suite."""
    try:
        fn()
    except Exception as e:  # noqa: BLE001
        check(False, f"{fn.__name__}: {type(e).__name__}: {e}")


def _first(glist, cls):
    return cls.cast(glist.data) if glist else None


def _batch_with_frame(nframes=1):
    """GstBuffer carrying an NvDsBatchMeta with one frame added."""
    hbuf = pyds._test_gst_buffer_with_batch(nframes)
    batch = pyds.gst_buffer_get_nvds_batch_meta(hbuf)
    frame = pyds.nvds_acquire_frame_meta_from_pool(batch)
    pyds.nvds_add_frame_meta_to_batch(batch, frame)
    return hbuf, batch, frame


def _copied_frame(hbuf):
    """gst_buffer_copy() → C deep copy of the batch; first frame of the copy."""
    hcopy = pyds._test_gst_buffer_copy(hbuf)
    check(hcopy, "gst_buffer_copy returned a buffer")
    cbatch = pyds.gst_buffer_get_nvds_batch_meta(hcopy)
    check(cbatch is not None, "copied buffer has NvDsBatchMeta")
    check(pyds.get_ptr(cbatch) != 0, "copied batch pointer")
    return hcopy, cbatch, _first(cbatch.frame_meta_list, pyds.NvDsFrameMeta)


# --------------------------------------------------------------------------
# NvDsMetaType: every enumerator in includes/nvdsmeta.h, same value, reachable
# as pyds.NvDsMetaType.X and as the module-level pyds.X (samples use both:
# segmentation uses pyds.NVDSINFER_SEGMENTATION_META, ssd-parser/test2/test4
# use pyds.NvDsMetaType.NVDSINFER_TENSOR_OUTPUT_META / NVDS_EVENT_MSG_META).


def _header_meta_types():
    text = (REPO / "includes/nvdsmeta.h").read_text()
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    body = re.search(r"typedef\s+enum\s*\{([^}]*)\}\s*NvDsMetaType\s*;", text, re.S)
    check(body is not None, "found NvDsMetaType in includes/nvdsmeta.h")
    values = {}
    nxt = 0
    for item in body.group(1).split(","):
        item = item.strip()
        if not item:
            continue
        if "=" in item:
            name, expr = (s.strip() for s in item.split("=", 1))
            for k, v in values.items():
                expr = re.sub(rf"\b{k}\b", str(v), expr)
            val = int(eval(expr, {"__builtins__": {}}))  # header arithmetic only
        else:
            name, val = item, nxt
        values[name] = val
        nxt = val + 1
    return values


def test_meta_type_enum():
    hdr = _header_meta_types()
    check(len(hdr) > 30, f"parsed {len(hdr)} NvDsMetaType enumerators")
    ns = getattr(pyds, "NvDsMetaType", None)
    check(ns is not None, "pyds.NvDsMetaType exists")
    if ns is None:
        return
    for name, val in hdr.items():
        check(int(getattr(ns, name, -999)) == val, f"NvDsMetaType.{name} == {val}")
        check(int(getattr(pyds, name, -999)) == val, f"module-level pyds.{name} == {val}")
    # deepstream_test_2 / test_4 comparisons compare meta_type against the enum
    check(ns.NVDS_EVENT_MSG_META == hdr["NVDS_EVENT_MSG_META"], "enum compares to int")


def _header_infer_data_types():
    """includes/nvdsinfer.h NvDsInferDataType. Savant indexes this at import."""
    text = (REPO / "includes/nvdsinfer.h").read_text()
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    body = re.search(r"typedef\s+enum\s*\{([^}]*)\}\s*NvDsInferDataType\s*;", text, re.S)
    check(body is not None, "found NvDsInferDataType in includes/nvdsinfer.h")
    values = {}
    nxt = 0
    for item in body.group(1).split(","):
        item = item.strip()
        if not item:
            continue
        if "=" in item:
            name, expr = (s.strip() for s in item.split("=", 1))
            for k, v in values.items():
                expr = re.sub(rf"\b{k}\b", str(v), expr)
            val = int(eval(expr, {"__builtins__": {}}))
        else:
            name, val = item, nxt
        values[name] = val
        nxt = val + 1
    return values


def test_infer_data_type_enum():
    hdr = _header_infer_data_types()
    check(set(hdr) >= {"FLOAT", "HALF", "INT8", "INT32"}, f"header has the layer types ({sorted(hdr)})")
    ns = getattr(pyds, "NvDsInferDataType", None)
    check(ns is not None, "pyds.NvDsInferDataType exists")
    if ns is None:
        return
    for name, val in hdr.items():
        check(int(getattr(ns, name, -999)) == val, f"NvDsInferDataType.{name} == {val}")
    check(int(ns.FLOAT) == 0, "FLOAT is the zero layer type")


# --------------------------------------------------------------------------
# deepstream_test_1 osd_sink_pad_buffer_probe shape.


def _test1_probe(batch_meta, frame_meta):
    obj_meta = pyds.NvDsObjectMeta.cast(frame_meta.obj_meta_list.data)
    obj_meta.rect_params.border_color.set(0.0, 0.0, 1.0, 0.8)
    display_meta = pyds.nvds_acquire_display_meta_from_pool(batch_meta)
    display_meta.num_labels = 1
    py_nvosd_text_params = display_meta.text_params[0]
    py_nvosd_text_params.display_text = "Frame Number=0 Number of Objects=1"
    py_nvosd_text_params.x_offset = 10
    py_nvosd_text_params.y_offset = 12
    py_nvosd_text_params.font_params.font_name = "Serif"
    py_nvosd_text_params.font_params.font_size = 10
    py_nvosd_text_params.font_params.font_color.set(1.0, 1.0, 1.0, 1.0)
    py_nvosd_text_params.set_bg_clr = 1
    py_nvosd_text_params.text_bg_clr.set(0.0, 0.0, 0.0, 1.0)
    check(
        pyds.get_string(py_nvosd_text_params.display_text).startswith("Frame Number=0"),
        "get_string(display_text)",
    )
    pyds.nvds_add_display_meta_to_frame(frame_meta, display_meta)


def _churn():
    """Allocate and free Python strings so a dangling pointer would be overwritten."""
    junk = [("Z" * 5) + str(i) for i in range(20000)]
    del junk
    gc.collect()


def test_test1_probe_shape():
    hbuf, batch, frame = _batch_with_frame()
    obj = pyds.nvds_acquire_obj_meta_from_pool(batch)
    pyds.nvds_add_obj_meta_to_frame(frame, obj, None)
    _test1_probe(batch, frame)  # locals (incl. the "Serif" str) die here
    _churn()

    hcopy, _cb, cframe = _copied_frame(hbuf)
    for tag, f in (("orig", frame), ("copy", cframe)):
        o = _first(f.obj_meta_list, pyds.NvDsObjectMeta)
        bc = o.rect_params.border_color
        check(
            (close(bc.red, 0), close(bc.green, 0), close(bc.blue, 1), close(bc.alpha, 0.8))
            == (True,) * 4,
            f"{tag}: border_color.set(r,g,b,a) wrote C memory",
        )
        d = _first(f.display_meta_list, pyds.NvDsDisplayMeta)
        tp = d.text_params[0]
        check(d.num_labels == 1, f"{tag}: num_labels")
        check(pyds.get_string(tp.display_text).startswith("Frame Number=0"), f"{tag}: text")
        check((tp.x_offset, tp.y_offset) == (10, 12), f"{tag}: offsets")
        check(pyds.get_string(tp.font_params.font_name) == "Serif", f"{tag}: font_name kept")
        check(tp.font_params.font_size == 10, f"{tag}: font_size")
        fc = tp.font_params.font_color
        check(
            all(close(v, 1.0) for v in (fc.red, fc.green, fc.blue, fc.alpha)),
            f"{tag}: font_color.set",
        )
        check(tp.set_bg_clr == 1, f"{tag}: set_bg_clr")
        bg = tp.text_bg_clr
        check(
            (close(bg.red, 0), close(bg.alpha, 1.0)) == (True, True),
            f"{tag}: text_bg_clr.set",
        )
    pyds._test_gst_buffer_unref(hcopy)
    pyds._test_gst_buffer_unref(hbuf)


def test_font_name_bytes_and_str():
    b = pyds.NvDsBatchMeta(1)
    d = pyds.nvds_acquire_display_meta_from_pool(b)
    d.text_params[1].font_params.font_name = b"Sans"
    d.text_params[2].font_params.font_name = "Mono"
    _churn()
    check(pyds.get_string(d.text_params[1].font_params.font_name) == "Sans", "font_name bytes")
    check(pyds.get_string(d.text_params[2].font_params.font_name) == "Mono", "font_name str")
    b.destroy()


# --------------------------------------------------------------------------
# deepstream_ssd_parser add_obj_meta_to_frame shape + Savant object calls.


def test_ssd_parser_obj_shape():
    hbuf, batch_meta, frame_meta = _batch_with_frame()
    obj_meta = pyds.nvds_acquire_obj_meta_from_pool(batch_meta)
    check(obj_meta is not None, "module nvds_acquire_obj_meta_from_pool")
    rect_params = obj_meta.rect_params
    rect_params.left, rect_params.top = 10.0, 20.0
    rect_params.width, rect_params.height = 30.0, 40.0
    rect_params.border_width = 3
    rect_params.border_color.red = 0.0
    rect_params.border_color.green = 0.0
    rect_params.border_color.blue = 1.0
    rect_params.border_color.alpha = 0.0
    rect_params.has_bg_color = 1
    rect_params.bg_color.set(0.5, 0.0, 0.0, 0.2)
    obj_meta.confidence = 0.75
    obj_meta.class_id = 2
    obj_meta.unique_component_id = 5
    obj_meta.object_id = 42
    obj_meta.tracker_confidence = 0.25
    obj_meta.obj_label = "car"
    text_params = obj_meta.text_params
    text_params.display_text = "car 0.75"
    text_params.x_offset = 10
    text_params.y_offset = 5
    text_params.font_params.font_name = "Serif"
    text_params.font_params.font_size = 10
    text_params.font_params.font_color.set(1.0, 1.0, 1.0, 1.0)
    text_params.set_bg_clr = 1
    text_params.text_bg_clr.set(0.0, 0.0, 0.0, 1.0)
    obj_meta.detector_bbox_info.org_bbox_coords.left = 1.0
    obj_meta.detector_bbox_info.org_bbox_coords.top = 2.0
    obj_meta.detector_bbox_info.org_bbox_coords.width = 3.0
    obj_meta.detector_bbox_info.org_bbox_coords.height = 4.0
    obj_meta.tracker_bbox_info.org_bbox_coords.left = 5.0
    obj_meta.misc_obj_info[0] = -7
    obj_meta.misc_obj_info[_HDR_MAX_USER_FIELDS - 1] = 1 << 40
    pyds.nvds_add_obj_meta_to_frame(frame_meta, obj_meta, None)
    check(frame_meta.num_obj_meta == 1, "module nvds_add_obj_meta_to_frame")

    child = pyds.nvds_acquire_obj_meta_from_pool(batch_meta)
    child.class_id = 9
    pyds.nvds_add_obj_meta_to_frame(frame_meta, child, obj_meta)
    _churn()

    hcopy, _cb, cframe = _copied_frame(hbuf)
    for tag, f in (("orig", frame_meta), ("copy", cframe)):
        node = f.obj_meta_list
        o = pyds.NvDsObjectMeta.cast(node.data)
        c = pyds.NvDsObjectMeta.cast(node.next.data)
        check(close(o.confidence, 0.75), f"{tag}: confidence setter")
        check(o.class_id == 2, f"{tag}: class_id")
        check(o.unique_component_id == 5, f"{tag}: unique_component_id")
        check(o.object_id == 42, f"{tag}: object_id setter")
        check(close(o.tracker_confidence, 0.25), f"{tag}: tracker_confidence")
        check(o.obj_label == "car", f"{tag}: obj_label")
        check(o.rect_params.border_width == 3, f"{tag}: border_width")
        check(o.rect_params.has_bg_color == 1, f"{tag}: has_bg_color")
        check(close(o.rect_params.bg_color.alpha, 0.2), f"{tag}: bg_color.set")
        tp = o.text_params
        check(pyds.get_string(tp.display_text) == "car 0.75", f"{tag}: obj text_params text")
        check((tp.x_offset, tp.y_offset) == (10, 5), f"{tag}: obj text offsets")
        check(pyds.get_string(tp.font_params.font_name) == "Serif", f"{tag}: obj font_name")
        check(tp.set_bg_clr == 1 and close(tp.text_bg_clr.alpha, 1.0), f"{tag}: obj bg clr")
        db = o.detector_bbox_info.org_bbox_coords
        check(
            (db.left, db.top, db.width, db.height) == (1.0, 2.0, 3.0, 4.0),
            f"{tag}: detector_bbox_info",
        )
        check(o.tracker_bbox_info.org_bbox_coords.left == 5.0, f"{tag}: tracker_bbox_info")
        check(o.misc_obj_info[0] == -7, f"{tag}: misc_obj_info[0]")
        check(o.misc_obj_info[_HDR_MAX_USER_FIELDS - 1] == 1 << 40, f"{tag}: misc_obj_info[3]")
        check(o.parent is None, f"{tag}: top-level parent is None")
        check(c.parent is not None and c.parent.class_id == 2, f"{tag}: child.parent")
        check(
            c.parent is not None and pyds.get_ptr(c.parent) == pyds.get_ptr(o),
            f"{tag}: parent points at the frame's own object",
        )
        check(o.base_meta.meta_type == pyds.NVDS_OBJ_META, f"{tag}: obj base_meta.meta_type")
    try:
        obj_meta.misc_obj_info[_HDR_MAX_USER_FIELDS] = 1
        check(False, "misc_obj_info index MAX_USER_FIELDS must raise IndexError")
    except IndexError:
        pass
    pyds._test_gst_buffer_unref(hcopy)

    # Savant: nvds_remove_obj_meta_from_frame
    pyds.nvds_remove_obj_meta_from_frame(frame_meta, child)
    check(frame_meta.num_obj_meta == 1, "nvds_remove_obj_meta_from_frame count")
    n = 0
    node = frame_meta.obj_meta_list
    while node:
        n += 1
        node = node.next
    check(n == 1, "nvds_remove_obj_meta_from_frame list")
    pyds._test_gst_buffer_unref(hbuf)


# --------------------------------------------------------------------------
# NvDsFrameMeta / NvDsBatchMeta header fields (test3 / imagedata / probe.py).


def test_frame_and_batch_fields():
    hbuf, batch, frame = _batch_with_frame(2)
    check(batch.max_frames_in_batch == 2, "batch.max_frames_in_batch")
    check(batch.num_frames_in_batch == 1, "batch.num_frames_in_batch after add")
    check(batch.base_meta.meta_type == pyds.NVDS_BATCH_META, "batch base_meta.meta_type")
    check(frame.base_meta.meta_type == pyds.NVDS_FRAME_META, "frame base_meta.meta_type")
    check(
        pyds.get_ptr(frame.base_meta.batch_meta) == pyds.get_ptr(batch),
        "frame base_meta.batch_meta is the owning batch",
    )
    frame.frame_num = 17
    frame.ntp_timestamp = 1_700_000_000_123_456_789
    frame.source_frame_width = 1920
    frame.source_frame_height = 1080
    frame.num_surfaces_per_frame = 1
    frame.surface_type = 0
    frame.surface_index = 3
    frame.bInferDone = 1
    frame.pipeline_width = 1280
    frame.pipeline_height = 720
    frame.misc_frame_info[1] = 99
    batch.misc_batch_info[2] = -5

    hcopy, cbatch, cframe = _copied_frame(hbuf)
    for tag, f in (("orig", frame), ("copy", cframe)):
        check(f.frame_num == 17, f"{tag}: frame_num")
        check(f.ntp_timestamp == 1_700_000_000_123_456_789, f"{tag}: ntp_timestamp u64")
        check(
            (f.source_frame_width, f.source_frame_height) == (1920, 1080),
            f"{tag}: source_frame_width/height",
        )
        check(f.num_surfaces_per_frame == 1, f"{tag}: num_surfaces_per_frame")
        check(f.surface_index == 3 and f.surface_type == 0, f"{tag}: surface_type/index")
        check(bool(f.bInferDone), f"{tag}: bInferDone")
        check((f.pipeline_width, f.pipeline_height) == (1280, 720), f"{tag}: pipeline w/h")
        check(f.misc_frame_info[1] == 99, f"{tag}: misc_frame_info")
    check(cbatch.misc_batch_info[2] == -5, "copy: misc_batch_info")
    pyds._test_gst_buffer_unref(hcopy)
    pyds._test_gst_buffer_unref(hbuf)


# --------------------------------------------------------------------------
# NvDsDisplayMeta arrow/circle/line params (nvll_osd_struct.h).


def test_display_arrow_circle_line():
    hbuf, batch, frame = _batch_with_frame()
    d = pyds.nvds_acquire_display_meta_from_pool(batch)
    d.num_lines = 1
    line = d.line_params[0]
    line.x1, line.y1, line.x2, line.y2 = 1, 2, 3, 4
    line.line_width = 2
    line.line_color.set(1.0, 0.0, 0.0, 1.0)
    d.num_arrows = 1
    arrow = d.arrow_params[0]
    arrow.x1, arrow.y1, arrow.x2, arrow.y2 = 5, 6, 7, 8
    arrow.arrow_width = 3
    arrow.arrow_head = 1  # NvOSD_Arrow_Head_Direction END_HEAD
    arrow.arrow_color.set(0.0, 1.0, 0.0, 1.0)
    d.num_circles = 1
    circle = d.circle_params[0]
    circle.xc, circle.yc, circle.radius = 50, 60, 7
    circle.circle_width = 2
    circle.circle_color.set(0.0, 0.0, 1.0, 1.0)
    circle.has_bg_color = 1
    circle.bg_color.set(0.1, 0.2, 0.3, 0.4)
    pyds.nvds_add_display_meta_to_frame(frame, d)

    hcopy, _cb, cframe = _copied_frame(hbuf)
    for tag, f in (("orig", frame), ("copy", cframe)):
        dm = _first(f.display_meta_list, pyds.NvDsDisplayMeta)
        ln = dm.line_params[0]
        check((ln.x1, ln.y1, ln.x2, ln.y2, ln.line_width) == (1, 2, 3, 4, 2), f"{tag}: line")
        check(close(ln.line_color.red, 1.0), f"{tag}: line_color.set")
        ar = dm.arrow_params[0]
        check((ar.x1, ar.y1, ar.x2, ar.y2, ar.arrow_width) == (5, 6, 7, 8, 3), f"{tag}: arrow")
        check(ar.arrow_head == 1, f"{tag}: arrow_head")
        check(close(ar.arrow_color.green, 1.0), f"{tag}: arrow_color")
        ci = dm.circle_params[0]
        check((ci.xc, ci.yc, ci.radius, ci.circle_width) == (50, 60, 7, 2), f"{tag}: circle")
        check(close(ci.circle_color.blue, 1.0), f"{tag}: circle_color")
        check(ci.has_bg_color == 1 and close(ci.bg_color.alpha, 0.4), f"{tag}: circle bg")
        check(dm.num_arrows == 1 and dm.num_circles == 1, f"{tag}: counts")
    for arr in ("arrow_params", "circle_params"):
        try:
            getattr(d, arr)[_HDR_MAX_ELEMENTS_IN_DISPLAY_META]
            check(False, f"{arr}[MAX_ELEMENTS_IN_DISPLAY_META] must raise IndexError")
        except IndexError:
            pass
    pyds._test_gst_buffer_unref(hcopy)
    pyds._test_gst_buffer_unref(hbuf)


# --------------------------------------------------------------------------
# Python mirrors of nvll_osd_struct.h must match the compiled header layout.
# Field lists below are transcribed from includes/nvll_osd_struct.h.

_OSD_FIELDS = {
    "NvOSD_ColorParams": ["red", "green", "blue", "alpha"],
    "NvBbox_Coords": ["left", "top", "width", "height"],
    "NvOSD_FontParams": ["font_name", "font_size", "font_color"],
    "NvOSD_TextParams": [
        "display_text",
        "x_offset",
        "y_offset",
        "font_params",
        "set_bg_clr",
        "text_bg_clr",
    ],
    "NvOSD_RectParams": [
        "left",
        "top",
        "width",
        "height",
        "border_width",
        "border_color",
        "has_bg_color",
        "reserved",
        "bg_color",
        "has_color_info",
        "color_id",
        "rotation_angle",
    ],
    "NvOSD_LineParams": ["x1", "y1", "x2", "y2", "line_width", "line_color"],
    "NvOSD_ArrowParams": [
        "x1",
        "y1",
        "x2",
        "y2",
        "arrow_width",
        "arrow_head",
        "arrow_color",
        "reserved",
    ],
    "NvOSD_CircleParams": [
        "xc",
        "yc",
        "radius",
        "circle_color",
        "has_bg_color",
        "bg_color",
        "circle_width",
        "reserved",
    ],
}


def _py_offset(cls, field):
    desc = getattr(cls, field, None)
    if hasattr(desc, "offset"):
        return desc.offset
    for name, *_ in cls._fields_:  # property-wrapped pointer fields
        if name.lstrip("_") == field:
            return getattr(cls, name).offset
    return None


def test_osd_layout_matches_header():
    for sname, fields in _OSD_FIELDS.items():
        cls = getattr(pyds, sname, None)
        check(cls is not None, f"pyds.{sname} exists")
        if cls is None:
            continue
        c_size = pyds._c_sizeof(sname)
        check(c_size > 0, f"C sizeof({sname}) known")
        check(ctypes.sizeof(cls) == c_size, f"sizeof({sname}) py={ctypes.sizeof(cls)} c={c_size}")
        for fld in fields:
            c_off = pyds._c_offsetof(sname, fld)
            check(c_off >= 0, f"C offsetof({sname}, {fld}) known")
            check(_py_offset(cls, fld) == c_off, f"offsetof({sname}.{fld}) matches header")


# --------------------------------------------------------------------------
# pybind11 semantics: unknown attribute writes raise, they are not kept in
# Python (the old behaviour made obj.unique_component_id = 1 a silent no-op).


def test_unknown_attribute_write_raises():
    b = pyds.NvDsBatchMeta(1)
    f = pyds.nvds_acquire_frame_meta_from_pool(b)
    o = pyds.nvds_acquire_obj_meta_from_pool(b)
    d = pyds.nvds_acquire_display_meta_from_pool(b)
    u = pyds.nvds_acquire_user_meta_from_pool(b)
    c = pyds.nvds_acquire_classifier_meta_from_pool(b)
    li = pyds.nvds_acquire_label_info_meta_from_pool(b)
    views = {
        "NvDsBatchMeta": b,
        "NvDsFrameMeta": f,
        "NvDsObjectMeta": o,
        "NvDsDisplayMeta": d,
        "NvDsUserMeta": u,
        "NvDsClassifierMeta": c,
        "NvDsLabelInfo": li,
        "NvDsBaseMeta": u.base_meta,
        "text_params[0]": d.text_params[0],
        "obj.text_params": o.text_params,
    }
    for name, v in views.items():
        try:
            v.no_such_field_385 = 1
            check(False, f"{name}: unknown attribute write must raise AttributeError")
        except AttributeError:
            pass
    b.destroy()


# --------------------------------------------------------------------------
# Frame/batch module functions + nvds_get_user_meta_type (Savant).


def test_module_functions():
    b = pyds.NvDsBatchMeta(2)
    f = pyds.nvds_acquire_frame_meta_from_pool(b)
    check(isinstance(f, pyds.NvDsFrameMeta), "nvds_acquire_frame_meta_from_pool")
    pyds.nvds_add_frame_meta_to_batch(b, f)
    check(b.num_frames_in_batch == 1, "nvds_add_frame_meta_to_batch")
    t1 = pyds.nvds_get_user_meta_type("MAINSTREAM.TEST385.A")
    t2 = pyds.nvds_get_user_meta_type("MAINSTREAM.TEST385.A")
    t3 = pyds.nvds_get_user_meta_type("MAINSTREAM.TEST385.B")
    start = pyds.NvDsMetaType.NVDS_START_USER_META
    check(int(t1) >= start, "user meta type >= NVDS_START_USER_META")
    check(int(t1) == int(t2), "same descriptor → same type")
    check(int(t1) != int(t3), "different descriptor → different type")
    b.destroy()


# --------------------------------------------------------------------------
# User meta copy/release callbacks (deepstream_test_4, pyds <= 1.1 form):
#   pyds.user_copyfunc(user_meta, meta_copy_func)
#   pyds.user_releasefunc(user_meta, meta_free_func)
#   pyds.unset_callback_funcs()   # before exit
# The meta engine calls both with the NvDsUserMeta* (nvdsmeta.h
# NvDsMetaCopyFunc / NvDsMetaReleaseFunc; META-MODEL user-meta rules).

_calls = {"copy": 0, "release": 0, "copy_src": []}
_PAYLOAD = b"mainstream-385\0"


def meta_copy_func(data, user_data):
    user_meta = pyds.NvDsUserMeta.cast(data)
    src = user_meta.user_meta_data
    _calls["copy"] += 1
    _calls["copy_src"].append(int(src))
    dst = pyds.alloc_buffer(len(_PAYLOAD))
    ctypes.memmove(dst, src, len(_PAYLOAD))
    return dst


def meta_free_func(data, user_data):
    user_meta = pyds.NvDsUserMeta.cast(data)
    _calls["release"] += 1
    pyds.free_buffer(user_meta.user_meta_data)


def _attach_payload(batch, frame, meta_type):
    um = pyds.nvds_acquire_user_meta_from_pool(batch)
    buf = pyds.alloc_buffer(len(_PAYLOAD))
    check(bool(buf), "alloc_buffer returns an address")
    ctypes.memmove(buf, _PAYLOAD, len(_PAYLOAD))
    um.user_meta_data = buf
    um.base_meta.meta_type = meta_type
    pyds.user_copyfunc(um, meta_copy_func)
    pyds.user_releasefunc(um, meta_free_func)
    check(bool(um.base_meta.copy_func), "base_meta.copy_func set")
    check(bool(um.base_meta.release_func), "base_meta.release_func set")
    pyds.nvds_add_user_meta_to_frame(frame, um)
    return buf


def test_user_meta_callbacks():
    mtype = pyds.nvds_get_user_meta_type("MAINSTREAM.TEST385.PAYLOAD")
    hbuf, batch, frame = _batch_with_frame()
    src = _attach_payload(batch, frame, mtype)

    hcopy, _cb, cframe = _copied_frame(hbuf)
    check(_calls["copy"] == 1, f"copy_func called once on gst_buffer_copy ({_calls['copy']})")
    check(_calls["copy_src"][:1] == [src], "copy_func got the source NvDsUserMeta")
    cu = _first(cframe.frame_user_meta_list, pyds.NvDsUserMeta)
    check(cu is not None, "copied frame has the user meta")
    if cu is not None:
        dst = int(cu.user_meta_data)
        check(dst and dst != src, "copied user_meta_data is what copy_func returned")
        check(ctypes.string_at(dst, len(_PAYLOAD)) == _PAYLOAD, "copied payload bytes")
        check(int(cu.base_meta.meta_type) == int(mtype), "copied meta_type")
    pyds._test_gst_buffer_unref(hcopy)
    check(_calls["release"] == 1, f"release_func on copy's release ({_calls['release']})")
    pyds._test_gst_buffer_unref(hbuf)
    check(_calls["release"] == 2, f"release_func on original's release ({_calls['release']})")

    # unset_callback_funcs(): later C calls must not reach Python (and not crash).
    hbuf2, batch2, frame2 = _batch_with_frame()
    _attach_payload(batch2, frame2, mtype)
    pyds.unset_callback_funcs()
    before = dict(_calls)
    hcopy2 = pyds._test_gst_buffer_copy(hbuf2)
    pyds._test_gst_buffer_unref(hcopy2)
    pyds._test_gst_buffer_unref(hbuf2)
    check(_calls["copy"] == before["copy"], "no copy callback after unset_callback_funcs")
    check(_calls["release"] == before["release"], "no release callback after unset")


def test_alloc_free_buffer():
    p = pyds.alloc_buffer(64)
    check(isinstance(p, int) and p != 0, "alloc_buffer → int address")
    check(ctypes.string_at(p, 64) == b"\0" * 64, "alloc_buffer zero-filled")
    pyds.free_buffer(p)
    pyds.free_buffer(0)  # NULL is a no-op
    check(True, "free_buffer")


def main():
    for t in (
        test_meta_type_enum,
        test_infer_data_type_enum,
        test_test1_probe_shape,
        test_font_name_bytes_and_str,
        test_ssd_parser_obj_shape,
        test_frame_and_batch_fields,
        test_display_arrow_circle_line,
        test_osd_layout_matches_header,
        test_unknown_attribute_write_raises,
        test_module_functions,
        test_user_meta_callbacks,
        test_alloc_free_buffer,
    ):
        run(t)
    if fails:
        print(f"\n{fails} FAILURES", file=sys.stderr)
        return 1
    print("pyds_lite sample-shape conformance passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
