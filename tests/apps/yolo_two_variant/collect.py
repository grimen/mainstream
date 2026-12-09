#!/usr/bin/env python3
"""Collect deepstream-app KITTI dumps and pair the two YOLO variants.

The KITTI line is the one written by write_kitti_output: label, three
unused fields, left, top, right, bottom, seven unused fields, confidence.
The file name is ``<app>_<source>_<frame>.txt``. This tool does not invent
boxes and it does not launch a substitute inference runtime.

nvinfer without a labelfile writes the class id ("0", "2"). The Triton
processor writes the COCO name ("person", "car"). Those two strings are the
same class. ``prerequisites`` looks for the pinned fixture ONNX and for
tests/apps/triton_yolo/verify.py.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import pathlib
import re
import sys

FRAME_RE = re.compile(r"^(\d{2})_(\d{3})_(\d{6})\.txt$")
CLASS_RE = re.compile(r"^[A-Za-z][A-Za-z0-9_-]*$")
COCO_IDS = {"0": "person", "2": "car"}
COMPONENTS = {"nvinfer": "custom-parser", "nvinferserver": "custom-processor"}
IOU_MIN = 0.5


class CollectError(Exception):
    def __init__(self, token: str, detail: str):
        super().__init__(detail)
        self.token = token
        self.detail = detail


def _sha256(path: pathlib.Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def _artifact(path: pathlib.Path, expected: str | None, token: str) -> dict:
    if not path.is_file():
        raise CollectError("MODEL_MISSING" if token == "MODEL_HASH" else token, f"missing {path}")
    actual = _sha256(path)
    if expected is not None and actual != expected:
        raise CollectError(token, f"{path} sha256 {actual} != {expected}")
    return {"path": str(path.resolve()), "sha256": actual}


def _iou(a: dict, b: dict) -> float:
    left = max(a["left"], b["left"])
    top = max(a["top"], b["top"])
    right = min(a["left"] + a["width"], b["left"] + b["width"])
    bottom = min(a["top"] + a["height"], b["top"] + b["height"])
    width = right - left
    height = bottom - top
    if width <= 0 or height <= 0:
        return 0.0
    inter = width * height
    union = a["width"] * a["height"] + b["width"] * b["height"] - inter
    if union <= 0:
        return 0.0
    return inter / union


def _parse_line(line: str, name: str, lineno: int) -> dict:
    parts = line.split()
    if len(parts) != 16:
        raise CollectError("PARSE_ERROR", f"{name}:{lineno} expected 16 fields, got {len(parts)}")
    label = COCO_IDS.get(parts[0], parts[0])
    if not CLASS_RE.fullmatch(label):
        raise CollectError("INVALID_CLASS", f"{name}:{lineno} class {label!r}")
    try:
        values = [float(item) for item in parts[1:]]
    except ValueError as error:
        raise CollectError("PARSE_ERROR", f"{name}:{lineno} {error}") from error
    if not all(math.isfinite(value) for value in values):
        raise CollectError("BAD_BOX", f"{name}:{lineno} non-finite geometry")
    left, top, right, bottom = values[3], values[4], values[5], values[6]
    width = right - left
    height = bottom - top
    if width <= 0 or height <= 0:
        raise CollectError("BAD_BOX", f"{name}:{lineno} non-positive box")
    confidence = values[-1]
    if not math.isfinite(confidence) or confidence < 0:
        raise CollectError("BAD_BOX", f"{name}:{lineno} confidence")
    return {
        "class": label,
        "left": left,
        "top": top,
        "width": width,
        "height": height,
        "confidence": confidence,
    }


def _load_kitti(directory: pathlib.Path, started_ns: int) -> list[dict]:
    if not directory.is_dir():
        raise CollectError("MISSING_FRAME", f"no KITTI directory {directory}")
    frames: dict[tuple[int, int], dict] = {}
    app_indexes = set()
    entries = sorted(path for path in directory.iterdir() if not path.name.startswith("."))
    if not entries:
        raise CollectError("MISSING_FRAME", f"empty KITTI directory {directory}")
    for path in entries:
        match = FRAME_RE.fullmatch(path.name)
        if not match or not path.is_file():
            raise CollectError("MIXED_BACKEND", f"unexpected KITTI entry {path.name}")
        stat = path.stat()
        if started_ns and stat.st_mtime_ns < started_ns:
            raise CollectError("STALE", f"{path.name} mtime {stat.st_mtime_ns} < {started_ns}")
        app_index, source_s, frame_s = match.groups()
        app_indexes.add(app_index)
        key = (int(source_s), int(frame_s))
        if key in frames:
            raise CollectError("MIXED_BACKEND", f"duplicate frame {path.name}")
        detections = []
        text = path.read_text(encoding="utf-8")
        for lineno, line in enumerate(text.splitlines(), start=1):
            if not line.strip():
                continue
            detections.append(_parse_line(line, path.name, lineno))
        frames[key] = {
            "source_id": key[0],
            "frame_num": key[1],
            "detections": detections,
            "file": path.name,
            "sha256": _sha256(path),
        }
    if len(app_indexes) != 1:
        raise CollectError("MIXED_BACKEND", f"app indexes {sorted(app_indexes)}")
    return [frames[key] for key in sorted(frames)]


def _expect_frames(frames: list[dict], expected: str | None) -> None:
    if not expected:
        return
    have = {(frame["source_id"], frame["frame_num"]) for frame in frames}
    wanted = set()
    for item in expected.split(","):
        source_s, frame_s = item.split(":")
        wanted.add((int(source_s), int(frame_s)))
    missing = sorted(wanted - have)
    if missing:
        raise CollectError("MISSING_FRAME", f"missing {missing}")


def capture(args: argparse.Namespace) -> dict:
    if args.variant not in COMPONENTS or args.component != COMPONENTS[args.variant]:
        raise CollectError(
            "UNPROVEN_BACKEND",
            f"variant {args.variant} component {args.component}",
        )
    if args.bus != "eos":
        raise CollectError("MISSING_EOS", f"bus {args.bus}")
    if args.exit_code != 0:
        raise CollectError("EXIT_CODE", f"process exit {args.exit_code}")
    if "memory:" not in args.caps:
        raise CollectError("UNPROVEN_BACKEND", "caps have no memory identity")
    if not args.device.strip() or not args.nonce.strip():
        raise CollectError("UNPROVEN_BACKEND", "device or nonce is empty")
    model = _artifact(pathlib.Path(args.model), args.model_sha256, "MODEL_HASH")
    clip = _artifact(pathlib.Path(args.clip), args.clip_sha256, "CLIP_HASH")
    config = _artifact(pathlib.Path(args.config), None, "CONFIG_MISSING")
    binary = _artifact(pathlib.Path(args.binary), None, "BINARY_MISSING")
    frames = _load_kitti(pathlib.Path(args.kitti_dir), args.started_ns)
    _expect_frames(frames, args.expect_frames)
    return {
        "variant": args.variant,
        "component": args.component,
        "backend": args.backend,
        "nonce": args.nonce,
        "command": args.command,
        "process_exit": args.exit_code,
        "bus": args.bus,
        "device": args.device,
        "caps": args.caps,
        "kitti_dir": str(pathlib.Path(args.kitti_dir).resolve()),
        "artifacts": {"model": model, "clip": clip, "config": config, "binary": binary},
        "frames": frames,
        "parser_errors": [],
        "verifier_460": "pending",
    }


def _flatten(evidence: dict) -> list[dict]:
    rows = []
    for frame in evidence["frames"]:
        for index, det in enumerate(frame["detections"]):
            rows.append({**det, "source_id": frame["source_id"], "frame_num": frame["frame_num"], "index": index})
    return rows


def pair(left: dict, right: dict) -> dict:
    if left["variant"] == right["variant"] or left["nonce"] == right["nonce"]:
        raise CollectError("MIXED_BACKEND", "runs are not the two distinct variants")
    if left["kitti_dir"] == right["kitti_dir"]:
        raise CollectError("MIXED_BACKEND", "both runs read the same KITTI directory")
    if {left["variant"], right["variant"]} != set(COMPONENTS):
        raise CollectError("UNPROVEN_BACKEND", "expected nvinfer and nvinferserver")
    if left["artifacts"]["model"]["sha256"] != right["artifacts"]["model"]["sha256"]:
        raise CollectError("MODEL_HASH", "variants used different model hashes")
    if left["artifacts"]["clip"]["sha256"] != right["artifacts"]["clip"]["sha256"]:
        raise CollectError("CLIP_HASH", "variants used different clip hashes")
    left_keys = {(frame["source_id"], frame["frame_num"]) for frame in left["frames"]}
    right_keys = {(frame["source_id"], frame["frame_num"]) for frame in right["frames"]}
    missing = sorted(left_keys.symmetric_difference(right_keys))
    by_side = {left["variant"]: _flatten(left), right["variant"]: _flatten(right)}
    first, second = sorted(by_side)
    candidates = []
    for i, a in enumerate(by_side[first]):
        for j, b in enumerate(by_side[second]):
            if a["source_id"] != b["source_id"] or a["frame_num"] != b["frame_num"]:
                continue
            if a["class"] != b["class"]:
                continue
            score = _iou(a, b)
            if score >= IOU_MIN:
                candidates.append((-score, i, j))
    candidates.sort()
    used_a: set[int] = set()
    used_b: set[int] = set()
    matches = []
    for neg, i, j in candidates:
        if i in used_a or j in used_b:
            continue
        used_a.add(i)
        used_b.add(j)
        a = by_side[first][i]
        matches.append(
            {
                "source_id": a["source_id"],
                "frame_num": a["frame_num"],
                "class": a["class"],
                "iou": -neg,
                first: i,
                second: j,
            }
        )
    unmatched = {
        first: [i for i in range(len(by_side[first])) if i not in used_a],
        second: [i for i in range(len(by_side[second])) if i not in used_b],
    }
    report = {
        "iou_threshold": IOU_MIN,
        "variants": [first, second],
        "matches": matches,
        "unmatched": unmatched,
        "missing_frames": [{"source_id": source, "frame_num": frame} for source, frame in missing],
        "verifier_460": "pending",
    }
    if missing or any(unmatched.values()):
        raise CollectError("UNMATCHED", json.dumps(report))
    return report


def prerequisites(repo: pathlib.Path) -> int:
    sample = repo / "src/apps/sample_apps/TritonOnnxYolo"
    staged = sample / "triton_model_repo/yolov3-10_onnx/1/yolov3-10.onnx"
    pinned = repo / "tests/fixtures/triton_yolo/yolov3-10.onnx"
    verifier = repo / "tests/apps/triton_yolo/verify.py"
    lines = []
    if not pinned.is_file() and not staged.is_file():
        lines.append(f"MODEL_MISSING {pinned}")
    if not verifier.is_file():
        lines.append(f"VERIFIER_PENDING {verifier}")
    if lines:
        print("\n".join(lines))
        print("PREREQUISITES_UNMET")
        return 2
    print("PREREQUISITES_MET")
    return 0


def _write(path: pathlib.Path, payload: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="cmd", required=True)

    cap = sub.add_parser("capture")
    cap.add_argument("--kitti-dir", required=True)
    cap.add_argument("--variant", required=True)
    cap.add_argument("--component", required=True)
    cap.add_argument("--backend", required=True)
    cap.add_argument("--nonce", required=True)
    cap.add_argument("--model", required=True)
    cap.add_argument("--model-sha256", required=True)
    cap.add_argument("--clip", required=True)
    cap.add_argument("--clip-sha256", required=True)
    cap.add_argument("--config", required=True)
    cap.add_argument("--binary", required=True)
    cap.add_argument("--device", required=True)
    cap.add_argument("--caps", required=True)
    cap.add_argument("--bus", required=True)
    cap.add_argument("--exit-code", type=int, required=True)
    cap.add_argument("--started-ns", type=int, default=0)
    cap.add_argument("--expect-frames", default=None)
    cap.add_argument("--command", action="append", default=[])
    cap.add_argument("--output", required=True)

    both = sub.add_parser("pair")
    both.add_argument("--left", required=True)
    both.add_argument("--right", required=True)
    both.add_argument("--output", required=True)

    pre = sub.add_parser("prerequisites")
    pre.add_argument("--repo", required=True)
    return parser


def main(argv: list[str] | None = None) -> int:
    args = _parser().parse_args(argv)
    try:
        if args.cmd == "prerequisites":
            return prerequisites(pathlib.Path(args.repo).resolve())
        if args.cmd == "capture":
            _write(pathlib.Path(args.output), capture(args))
            return 0
        left = json.loads(pathlib.Path(args.left).read_text(encoding="utf-8"))
        right = json.loads(pathlib.Path(args.right).read_text(encoding="utf-8"))
        try:
            report = pair(left, right)
        except CollectError as error:
            if error.token == "UNMATCHED":
                pathlib.Path(args.output).write_text(error.detail + "\n", encoding="utf-8")
            raise
        _write(pathlib.Path(args.output), report)
        return 0
    except CollectError as error:
        print(f"{error.token} {error.detail}", file=sys.stderr)
        return 2 if error.token in {"MODEL_MISSING", "VERIFIER_PENDING"} else 1


if __name__ == "__main__":
    raise SystemExit(main())
