"""Launch the unchanged action sample and validate direct metadata events.

The companion preload library observes the sample's existing inference pad and
bus watch. This module never derives tensor or classifier facts from stdout.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import pathlib
import re
import secrets
import stat
import subprocess
import sys
import tempfile
import time
from urllib.parse import unquote, urlparse

EXPECTED_SHAPE = [4, 3, 32, 224, 224]
EXPECTED_ROIS = set(range(4))
MAX_TRACE_BYTES = 16 * 1024 * 1024


class EvidenceError(ValueError):
    """The capture cannot establish the packet's runtime facts."""


def _unique_pairs(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise EvidenceError(f"duplicate JSON key: {key}")
        result[key] = value
    return result


def _trace_bytes(path, started_ns):
    """Read a bounded, single-link regular trace stable for this observation."""
    path = pathlib.Path(path)
    try:
        named = path.lstat()
        if not stat.S_ISREG(named.st_mode) or named.st_nlink != 1:
            raise EvidenceError("probe trace must be a single-link regular file")
        fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
        with os.fdopen(fd, "rb") as source:
            before = os.fstat(source.fileno())
            if (
                not stat.S_ISREG(before.st_mode)
                or before.st_nlink != 1
                or (before.st_dev, before.st_ino) != (named.st_dev, named.st_ino)
                or before.st_size > MAX_TRACE_BYTES
            ):
                raise EvidenceError("changed or oversized probe trace")
            if started_ns is not None and before.st_mtime_ns < started_ns:
                raise EvidenceError("stale probe trace")
            data = source.read(MAX_TRACE_BYTES + 1)
            after = os.fstat(source.fileno())
            final = path.lstat()
            fields = ("st_dev", "st_ino", "st_size", "st_mtime_ns", "st_ctime_ns")
            if (
                len(data) > MAX_TRACE_BYTES
                or len(data) != before.st_size
                or not stat.S_ISREG(final.st_mode)
                or after.st_nlink != 1
                or final.st_nlink != 1
                or any(getattr(before, key) != getattr(after, key) for key in fields)
                or any(getattr(after, key) != getattr(final, key) for key in fields)
            ):
                raise EvidenceError("probe trace changed during capture")
            return data
    except OSError as error:
        raise EvidenceError("cannot read a stable probe trace") from error


def validate_capture(path, *, nonce, pid, exit_code, started_ns=None):
    """Validate the JSONL stream written by the in-process metadata probe."""
    if exit_code != 0:
        raise EvidenceError(f"sample exited with status {exit_code}")

    try:
        events = [
            json.loads(line, object_pairs_hook=_unique_pairs)
            for line in _trace_bytes(path, started_ns).decode("utf-8").splitlines()
        ]
    except (UnicodeError, json.JSONDecodeError) as error:
        raise EvidenceError("invalid probe JSONL") from error
    if not events or not isinstance(events[0], dict) or events[0].get("kind") != "start":
        raise EvidenceError("no in-process probe start")
    if any(
        not isinstance(event, dict) or event.get("pid") != pid or event.get("nonce") != nonce
        for event in events
    ):
        raise EvidenceError("probe provenance does not match launched process")

    results = []
    last_frame = {}
    bus_terminal = None
    observed_shape = None
    observed_gpu_id = None
    for index, event in enumerate(events):
        kind = event.get("kind")
        if index == 0:
            continue
        if kind == "buffer":
            if bus_terminal is not None:
                raise EvidenceError("metadata arrived after terminal bus event")
            shape = event.get("shape")
            if shape != EXPECTED_SHAPE or any(type(x) is not int or x <= 0 for x in shape):
                raise EvidenceError("tensor rank or dimensions differ from 3D contract")
            caps = event.get("caps")
            if not isinstance(caps, str) or not caps or "memory:" not in caps:
                raise EvidenceError("missing pad caps or memory identity")
            gpu_id = event.get("gpu_id")
            if type(gpu_id) is not int or gpu_id < 0:
                raise EvidenceError("missing tensor device ID")
            if observed_gpu_id is not None and gpu_id != observed_gpu_id:
                raise EvidenceError("tensor device ID changed within one run")
            observed_gpu_id = gpu_id
            rois = event.get("rois")
            if not isinstance(rois, list) or len(rois) != 4:
                raise EvidenceError("expected four ROI results in tensor batch")
            ids = set()
            frames = set()
            for roi in rois:
                if not isinstance(roi, dict):
                    raise EvidenceError("invalid ROI record")
                source = roi.get("source_id")
                roi_id = roi.get("roi_id")
                frame = roi.get("frame_num")
                label = roi.get("label")
                if type(source) is not int or type(roi_id) is not int or source != roi_id:
                    raise EvidenceError("ROI identity does not match configured source")
                if type(frame) is not int or frame < 31:
                    raise EvidenceError("result before first complete 32-frame sequence")
                if not isinstance(label, str) or not label.strip():
                    raise EvidenceError("missing direct classifier label")
                if source in last_frame and frame <= last_frame[source]:
                    raise EvidenceError("ROI sequence did not advance")
                ids.add(source)
                frames.add(frame)
                results.append(
                    {"source_id": source, "roi_id": roi_id, "frame_num": frame, "label": label}
                )
            if ids != EXPECTED_ROIS or len(frames) != 1:
                raise EvidenceError("ROI sources or frame identities disagree")
            for roi in rois:
                last_frame[roi["source_id"]] = roi["frame_num"]
            observed_shape = shape
        elif kind == "bus":
            message = event.get("message")
            if message == "error":
                raise EvidenceError("direct GStreamer bus error")
            if message != "eos" or bus_terminal is not None:
                raise EvidenceError("unexpected terminal bus event")
            bus_terminal = index
        else:
            raise EvidenceError(f"unexpected probe event: {kind}")

    if not results or bus_terminal != len(events) - 1:
        raise EvidenceError("missing complete metadata and direct bus EOS")
    return {
        "tensor_shape": observed_shape,
        "tensor_gpu_id": observed_gpu_id,
        "results": results,
        "events": events,
        "process_exit": exit_code,
    }


def _sha256(path):
    """Hash one stable regular artifact without loading the model into memory."""
    path = pathlib.Path(path)
    named = path.lstat()
    if not stat.S_ISREG(named.st_mode):
        raise EvidenceError("artifact must be a regular file")
    digest = hashlib.sha256()
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(fd, "rb") as source:
        before = os.fstat(source.fileno())
        if not stat.S_ISREG(before.st_mode) or (before.st_dev, before.st_ino) != (
            named.st_dev, named.st_ino
        ):
            raise EvidenceError("artifact changed before hashing")
        remaining = before.st_size
        while remaining:
            chunk = source.read(min(remaining, 1024 * 1024))
            if not chunk:
                raise EvidenceError("artifact truncated during hashing")
            digest.update(chunk)
            remaining -= len(chunk)
        if source.read(1):
            raise EvidenceError("artifact grew during hashing")
        after = os.fstat(source.fileno())
        final = path.lstat()
        fields = ("st_dev", "st_ino", "st_size", "st_mtime_ns", "st_ctime_ns")
        if not stat.S_ISREG(final.st_mode) or any(
            getattr(before, key) != getattr(after, key)
            or getattr(after, key) != getattr(final, key) for key in fields
        ):
            raise EvidenceError("artifact changed during hashing")
    return digest.hexdigest()


def _artifacts(args, names):
    result = {
        name: {"path": str(getattr(args, name)), "sha256": _sha256(getattr(args, name))}
        for name in names
    }
    result["clips"] = [{"path": str(path), "sha256": _sha256(path)} for path in args.clips]
    if result["model"]["sha256"] != args.model_sha256 or [
        clip["sha256"] for clip in result["clips"]
    ] != args.clip_sha256:
        raise EvidenceError("artifact snapshot differs from model/clip pins")
    return result


def _config_value(path, key):
    matches = re.findall(
        rf"^\s*{re.escape(key)}\s*=\s*([^#\n]+)", pathlib.Path(path).read_text(), re.MULTILINE
    )
    if len(matches) != 1:
        raise EvidenceError(f"expected one {key} in {path}")
    return matches[0].strip()


def _check_bundle(args):
    config_dir = args.config.parent
    preprocess_facts = {
        "network-input-shape": "4;3;32;224;224",
        "stride": "1",
        "subsample": "0",
        "src-ids": "0;1;2;3",
        "process-on-roi": "1",
    }
    for key, expected in preprocess_facts.items():
        if _config_value(args.preprocess_config, key).replace(" ", "") != expected:
            raise EvidenceError(f"preprocess {key} differs from packet contract")
    for source in range(4):
        if _config_value(args.preprocess_config, f"roi-params-src-{source}") != "0;0;1280;720":
            raise EvidenceError(f"source {source} ROI differs from packet contract")
    for key, expected in (("batch-size", "4"), ("input-tensor-from-meta", "1")):
        if _config_value(args.infer_config, key) != expected:
            raise EvidenceError(f"inference {key} differs from packet contract")
    for key, expected in (
        ("preprocess-config", args.preprocess_config),
        ("infer-config", args.infer_config),
    ):
        configured = pathlib.Path(_config_value(args.config, key))
        actual = (config_dir / configured).resolve()
        if actual != expected:
            raise EvidenceError(f"{key} does not resolve to supplied file")
    configured_library = pathlib.Path(_config_value(args.preprocess_config, "custom-lib-path"))
    if (config_dir / configured_library).resolve() != args.custom_library:
        raise EvidenceError("custom library differs from preprocess config")
    configured_model = pathlib.Path(_config_value(args.infer_config, "onnx-file"))
    if (config_dir / configured_model).resolve() != args.model:
        raise EvidenceError("ONNX model differs from infer config")
    uris = _config_value(args.config, "uri-list").split(";")
    if len(uris) != 4:
        raise EvidenceError("expected four configured clip URIs")
    clips = []
    for uri in uris:
        parsed = urlparse(uri)
        if parsed.scheme != "file" or parsed.netloc not in ("", "localhost"):
            raise EvidenceError("clip URI must be a local file")
        clips.append(pathlib.Path(unquote(parsed.path)).resolve())
    if clips != args.clips:
        raise EvidenceError("configured clips differ from supplied clips")
    if _sha256(args.model) != args.model_sha256:
        raise EvidenceError("ONNX model hash differs from pin")
    if [_sha256(path) for path in args.clips] != args.clip_sha256:
        raise EvidenceError("clip hash differs from pin")


def run(args):
    names = (
        "binary",
        "config",
        "preprocess_config",
        "infer_config",
        "custom_library",
        "model",
        "probe_library",
    )
    for name in names:
        setattr(args, name, pathlib.Path(getattr(args, name)).resolve(strict=True))
    args.clips = [pathlib.Path(path).resolve(strict=True) for path in args.clips]
    if len(args.clips) != 4 or len(args.clip_sha256) != 4:
        raise EvidenceError("four clip paths and SHA-256 pins are required")
    _check_bundle(args)
    if args.output.exists():
        raise EvidenceError("output already exists; refusing stale evidence")
    command = [str(args.binary), "-c", str(args.config)]
    artifacts = _artifacts(args, names)
    with tempfile.TemporaryDirectory(prefix="action-tensor-evidence-") as directory:
        trace = pathlib.Path(directory) / "probe.jsonl"
        nonce = secrets.token_hex(24)
        env = os.environ.copy()
        env["LD_PRELOAD"] = str(args.probe_library)
        env["ACTION_TENSOR_EVIDENCE_TRACE"] = str(trace)
        env["ACTION_TENSOR_EVIDENCE_NONCE"] = nonce
        started_ns = time.time_ns()
        process = subprocess.Popen(
            command,
            cwd=args.config.parent,
            env=env,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
            text=True,
        )
        try:
            _, stderr = process.communicate(timeout=args.timeout)
        except subprocess.TimeoutExpired as error:
            process.kill()
            process.communicate()
            raise EvidenceError("sample timed out without direct bus EOS") from error
        if not trace.exists():
            raise EvidenceError(f"sample did not load the in-process probe: {stderr[-500:]}")
        evidence = validate_capture(
            trace, nonce=nonce, pid=process.pid, exit_code=process.returncode, started_ns=started_ns
        )
    if _artifacts(args, names) != artifacts:
        raise EvidenceError("artifacts changed during sample execution")
    evidence.update(
        {"command": command, "device": args.device, "backend": args.backend, "artifacts": artifacts}
    )
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("x", encoding="utf-8") as output:
        json.dump(evidence, output, indent=2)
        output.write("\n")
    return args.output


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    for name in (
        "binary",
        "config",
        "preprocess-config",
        "infer-config",
        "custom-library",
        "model",
        "model-sha256",
        "probe-library",
        "output",
        "device",
        "backend",
    ):
        parser.add_argument("--" + name, required=True)
    parser.add_argument("--clip", dest="clips", action="append", required=True)
    parser.add_argument("--clip-sha256", action="append", required=True)
    parser.add_argument("--timeout", type=int, default=180)
    args = parser.parse_args(argv)
    args.output = pathlib.Path(args.output).resolve()
    try:
        print(run(args))
    except (EvidenceError, OSError, ValueError) as error:
        print(f"action tensor evidence failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
