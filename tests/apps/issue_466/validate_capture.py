"""Independent oracle for MaskTracker app metadata and SAM2 memory behavior."""

import math
from collections import defaultdict


def finite_number(value):
    return type(value) in (int, float) and math.isfinite(value)


def validate_capture(
    capture,
    *,
    expected_tracker_sha256,
    expected_tracker_path,
    min_observed_frames=3,
    min_id_span=2,
    min_center_shift_px=1.0,
    bbox_dimension_tolerance_px=1.0,
    min_sam2_memory_updates=1,
):
    if capture.get("origin") != "deepstream-app:deepstream-masktracker":
        raise ValueError("trace must come from the named unmodified app")
    if capture.get("backend") != "MaskTracker/SAM2":
        raise ValueError("detector-only or mask associator is insufficient")
    closed_tracker = "/opt/nvidia/deepstream/deepstream/lib/libnvds_nvmultiobjecttracker.so"
    loaded = capture.get("loaded_tracker")
    if not isinstance(loaded, dict):
        raise ValueError("missing loaded tracker identity")
    actual_path = loaded.get("resolved_path")
    actual_sha = loaded.get("sha256")
    if (
        not isinstance(actual_path, str)
        or not actual_path.startswith("/")
        or actual_path == closed_tracker
        or expected_tracker_path == closed_tracker
    ):
        raise ValueError("closed or unresolved tracker library path")
    if actual_path != expected_tracker_path:
        raise ValueError("loaded tracker path differs from pinned open tracker")
    if not isinstance(actual_sha, str) or actual_sha != expected_tracker_sha256:
        raise ValueError("loaded tracker hash differs from pinned open tracker")
    if capture.get("eos") is not True:
        raise ValueError("app did not reach EOS")
    updates = capture.get("sam2_memory_updates")
    if type(updates) is not int or updates < min_sam2_memory_updates:
        raise ValueError("no observed SAM2 memory update")
    frames = capture.get("frames")
    if not isinstance(frames, list) or len(frames) < min_observed_frames:
        raise ValueError("insufficient clip frames")

    tracks = defaultdict(list)
    prior_frame = -1
    for entry in frames:
        if not isinstance(entry, dict):
            raise ValueError("malformed frame")
        frame = entry.get("frame")
        objects = entry.get("objects")
        if type(frame) is not int or frame <= prior_frame:
            raise ValueError("frames must advance")
        prior_frame = frame
        if not isinstance(objects, list):
            raise ValueError("missing object metadata")
        ids_in_frame = set()
        for obj in objects:
            if not isinstance(obj, dict):
                raise ValueError("malformed tracked object")
            object_id = obj.get("id")
            if type(object_id) is not int or object_id < 0 or object_id == 2**64 - 1:
                raise ValueError("invalid tracked object ID")
            if object_id in ids_in_frame:
                raise ValueError("duplicate tracked object ID in frame")
            ids_in_frame.add(object_id)
            bbox = obj.get("bbox")
            if not isinstance(bbox, list) or len(bbox) != 4 or not all(map(finite_number, bbox)):
                raise ValueError("invalid bbox")
            x, y, width, height = bbox
            if width <= 0 or height <= 0:
                raise ValueError("empty bbox")
            mask = obj.get("mask")
            if not isinstance(mask, dict):
                raise ValueError("tracked object has no mask")
            mw, mh = mask.get("width"), mask.get("height")
            count, bounds = mask.get("positive_pixels"), mask.get("active_bounds")
            if type(mw) is not int or type(mh) is not int or mw <= 0 or mh <= 0:
                raise ValueError("invalid mask dimensions")
            if (
                abs(mw - width) > bbox_dimension_tolerance_px
                or abs(mh - height) > bbox_dimension_tolerance_px
            ):
                raise ValueError("mask dimensions do not match bbox")
            if type(count) is not int or not 0 < count <= mw * mh:
                raise ValueError("mask has no positive pixels")
            if (
                not isinstance(bounds, list)
                or len(bounds) != 4
                or any(type(v) is not int for v in bounds)
            ):
                raise ValueError("missing active mask bounds")
            left, top, right, bottom = bounds
            if not (0 <= left <= right < mw and 0 <= top <= bottom < mh):
                raise ValueError("active mask pixels leave bbox")
            tracks[object_id].append((frame, x + width / 2, y + height / 2))

    if not tracks:
        raise ValueError("no tracked objects")
    persistent = False
    for positions in tracks.values():
        if len(positions) < 2:
            continue
        if positions[-1][0] - positions[0][0] < min_id_span:
            continue
        dx = positions[-1][1] - positions[0][1]
        dy = positions[-1][2] - positions[0][2]
        if math.hypot(dx, dy) >= min_center_shift_px:
            persistent = True
    if not persistent:
        raise ValueError("no persistent moving masked ID")
