# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import json
import re
import subprocess
from pathlib import Path


def frame_objects(frame):
    objects = frame.get("objects") or (frame.get("metadata") or {}).get("objects") or []
    if not isinstance(objects, list):
        raise AssertionError("frame objects must be a list")
    return objects


def load_frames(location, *, growing=False):
    path = Path(location)
    if not path.is_file() or path.stat().st_size == 0:
        raise AssertionError("metadata sink produced no output")
    frames = []
    with path.open("rb") as stream:
        for line in stream:
            if growing and not line.endswith(b"\n"):
                break
            if line.strip():
                value = json.loads(line)
                if isinstance(value, dict):
                    frames.append(value)
    if not frames:
        raise AssertionError("metadata sink produced no frames")
    return frames


def dimensions_available(dimensions, frames, artifacts):
    remaining = {
        (width, height)
        for width, height in dimensions
        if not any(
            frame.get("width") == width and frame.get("height") == height for frame in frames
        )
    }
    if not remaining:
        return True
    import cv2

    seen_directories = set()
    for path in artifacts:
        path = Path(path)
        if path.suffix.lower() not in (".jpeg", ".jpg", ".png") or path.parent in seen_directories:
            continue
        seen_directories.add(path.parent)
        image = cv2.imread(str(path))
        if image is None:
            continue
        height, width = image.shape[:2]
        remaining.discard((width, height))
        if not remaining:
            return True
    return False


def validate_result(spec, completed, app_output, evidence):
    if not completed:
        raise AssertionError("application failed; stale output is not acceptance")
    critical_lines = [
        line
        for line in app_output.splitlines()
        if "GStreamer-CRITICAL" in line
        and "The created element should be floating, this is probably caused by faulty bindings"
        not in line
    ]
    expected_exceptions = spec.get("expected_exceptions") or []
    has_expected_exception = any(exception in app_output for exception in expected_exceptions)
    failures = []
    if "Traceback (most recent call last)" in app_output and not has_expected_exception:
        failures.append("Python traceback")
    if "ERROR from element" in app_output:
        failures.append("GStreamer element error")
    if any(
        marker in app_output
        for marker in ("double free", "free():", "heap corruption", "corruption (!")
    ):
        failures.append("native allocator error")
    if critical_lines:
        failures.extend(critical_lines)
    unexpected_error_lines = [
        line
        for line in app_output.splitlines()
        if " > ERROR" in line and not (has_expected_exception and "python::exception" in line)
    ]
    if unexpected_error_lines:
        failures.append("application error log")
    if failures:
        raise AssertionError(f"application reported an error: {failures}")
    minimum = spec.get("min_frames", 1)
    frames = evidence.get("frames") or []
    if len(frames) < minimum:
        raise AssertionError(f"expected at least {minimum} frames, got {len(frames)}")

    required_sources = set(spec.get("source_ids") or [])
    actual_sources = {str(frame.get("source_id")) for frame in frames}
    missing_sources = required_sources - actual_sources
    if missing_sources:
        raise AssertionError(f"missing per-source output: {sorted(missing_sources)}")

    labels = {
        str(obj.get("label"))
        for frame in frames
        for obj in frame_objects(frame)
        if isinstance(obj, dict)
    }
    missing_labels = set(spec.get("labels") or []) - labels
    if missing_labels:
        raise AssertionError(f"missing application objects: {sorted(missing_labels)}")

    attributes = {
        str(attr.get("name"))
        for frame in frames
        for obj in frame_objects(frame)
        if isinstance(obj, dict)
        for attr in (obj.get("attributes") or [])
        if isinstance(attr, dict)
    }
    missing_attributes = set(spec.get("attributes") or []) - attributes
    if missing_attributes:
        raise AssertionError(f"missing application attributes: {sorted(missing_attributes)}")

    for pattern in spec.get("log_patterns") or []:
        if not re.search(pattern, app_output, re.MULTILINE):
            raise AssertionError(f"missing application log evidence: {pattern}")

    missing_control = set(spec.get("control_required") or []) - set(evidence.get("control") or [])
    if missing_control:
        raise AssertionError(f"missing live application controls: {sorted(missing_control)}")

    artifacts = []
    for name in spec.get("artifacts") or []:
        matches = [
            path
            for path in Path(evidence["work"]).glob(name)
            if path.is_file() and path.stat().st_size > 0
        ]
        if not matches:
            raise AssertionError(f"missing or empty application artifact: {name}")
        artifacts.append(str(matches[0]))
        if matches[0].suffix.lower() in (".jpeg", ".jpg", ".png"):
            import cv2

            if cv2.imread(str(matches[0])) is None:
                raise AssertionError(f"image artifact does not decode: {matches[0]}")
        if matches[0].suffix == ".mov":
            probe = subprocess.run(
                [
                    "ffprobe",
                    "-v",
                    "error",
                    "-count_frames",
                    "-select_streams",
                    "v:0",
                    "-show_entries",
                    "stream=nb_read_frames",
                    "-of",
                    "json",
                    str(matches[0]),
                ],
                check=False,
                capture_output=True,
                text=True,
            )
            if probe.returncode != 0:
                raise AssertionError(
                    f"video artifact does not decode: {matches[0]}: {probe.stderr}"
                )
            streams = json.loads(probe.stdout).get("streams") or []
            decoded = int(streams[0].get("nb_read_frames", 0)) if streams else 0
            if decoded < min(8, minimum):
                raise AssertionError(
                    f"video artifact has only {decoded} decodable frames: {matches[0]}"
                )

    video_difference = None
    if spec.get("min_video_difference") is not None:
        import cv2
        import numpy as np

        reference = cv2.VideoCapture(str(evidence["reference"]))
        transformed = cv2.VideoCapture(artifacts[0])
        differences = []
        while True:
            reference_ok, source_frame = reference.read()
            transformed_ok, output_frame = transformed.read()
            if not reference_ok or not transformed_ok:
                break
            if source_frame.shape != output_frame.shape:
                raise AssertionError("transformed video dimensions differ from its source")
            differences.append(
                float(
                    np.mean(
                        np.abs(source_frame.astype(np.float32) - output_frame.astype(np.float32))
                    )
                )
            )
        if len(differences) < min(8, minimum):
            raise AssertionError("fewer than eight source/output frame pairs decoded")
        video_difference = max(differences)
        if video_difference < spec["min_video_difference"]:
            raise AssertionError(
                f"output is not transformed: maximum frame difference {video_difference}"
            )

    for dimension in spec.get("dimensions") or []:
        width, height = dimension
        if not dimensions_available([dimension], frames, artifacts):
            raise AssertionError(f"no output frame has dimensions {width}x{height}")

    summary = {
        "frames": len(frames),
        "objects": sum(len(frame_objects(frame)) for frame in frames),
        "sources": sorted(actual_sources),
        "labels": sorted(labels),
        "attributes": sorted(attributes),
        "artifacts": artifacts,
    }
    if spec.get("object_required") and summary["objects"] == 0:
        raise AssertionError("application produced no objects")
    if not any((frames, app_output.strip(), artifacts)):
        raise AssertionError("EOS alone is not application-specific evidence")
    return summary
