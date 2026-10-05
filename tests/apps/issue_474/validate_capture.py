"""Independent acceptance oracle for packet 474 TAO app captures."""

import math
import re

SHA = re.compile(r"[0-9a-f]{64}\Z")


def _sha(value):
    return isinstance(value, str) and SHA.fullmatch(value) is not None


def validate_manifest(manifest, require_shipped=False):
    if manifest.get("schema") != 1 or not manifest.get("variants"):
        raise ValueError("invalid manifest schema or empty catalog")
    if not require_shipped:
        return
    media = manifest["media"]
    if not all(media.get(k) is not None for k in ("path", "width", "height", "seed")) or not _sha(
        media.get("sha256")
    ):
        raise ValueError("media provenance is unpinned")
    if media["width"] <= 0 or media["height"] <= 0:
        raise ValueError("invalid media dimensions")
    observer = manifest["observer"]
    if not observer.get("path") or not _sha(observer.get("sha256")):
        raise ValueError("observer is unpinned")
    models = {m["id"]: m for m in manifest["models"]}
    for name, spec in manifest["variants"].items():
        if spec["status"] == "open_backend_absent":
            continue
        model = models.get(spec["model_id"])
        if not model or not model.get("path") or not _sha(model.get("sha256")):
            raise ValueError(f"{name}: model provenance is unpinned")
        if (
            not spec.get("config_path")
            or not _sha(spec.get("config_sha256"))
            or not _sha(spec.get("source_sha256"))
            or not spec.get("command")
        ):
            raise ValueError(f"{name}: command/config is unpinned")
        if spec.get("expected") is None:
            raise ValueError(f"{name}: expected output is unpinned")


def _boxes(actual, expected, min_iou):
    if (
        not isinstance(actual, list)
        or not isinstance(expected, list)
        or len(actual) != len(expected)
        or not actual
    ):
        raise ValueError("wrong detection box count")
    for a, e in zip(actual, expected):
        if not all(
            isinstance(b, list)
            and len(b) == 4
            and all(isinstance(x, (int, float)) and math.isfinite(x) for x in b)
            for b in (a, e)
        ):
            raise ValueError("invalid box coordinates")
        if not all(b[2] > b[0] and b[3] > b[1] for b in (a, e)):
            raise ValueError("invalid box geometry")
        iw = max(0, min(a[2], e[2]) - max(a[0], e[0]))
        ih = max(0, min(a[3], e[3]) - max(a[1], e[1]))
        inter = iw * ih
        aa = (a[2] - a[0]) * (a[3] - a[1])
        ea = (e[2] - e[0]) * (e[3] - e[1])
        if inter / (aa + ea - inter) < min_iou:
            raise ValueError("detection box IoU below threshold")


def validate_capture(manifest, name, capture):
    spec = manifest["variants"].get(name)
    if not spec or spec["status"] == "open_backend_absent":
        raise ValueError("unknown or unsupported variant")
    if capture.get("variant") != name or capture.get("eos") is not True:
        raise ValueError("wrong variant or EOS missing")
    observations = capture.get("observations")
    if not isinstance(observations, dict) or spec["oracle"] not in observations:
        raise ValueError("variant output missing")
    expected = spec.get("expected")
    actual = observations[spec["oracle"]]
    if expected is None:
        raise ValueError("independent expected output missing")
    if spec["oracle"] == "boxes":
        _boxes(actual, expected, manifest["tolerances"]["boxes_iou_min"])
    elif spec["oracle"] == "mask_coverage":
        if (
            not isinstance(actual, (int, float))
            or not math.isfinite(actual)
            or not 0 <= actual <= 1
            or abs(actual - expected) > manifest["tolerances"]["mask_coverage_abs"]
        ):
            raise ValueError("mask coverage outside tolerance")
    elif not isinstance(actual, str) or actual != expected:
        raise ValueError("wrong exact label/text")
    return True
