#!/usr/bin/env python3
"""Fail-closed oracle for an independently captured test3 caps/frame record.

This does not collect evidence. The AMD acceptance run must supply a record
from the unmodified app plus a pad/buffer probe in the real runtime.
"""

import json
import re
import sys

EXPECTED = {0: (10, 640, 480), 1: (14, 320, 240)}
SHA256 = re.compile(r"[0-9a-f]{64}\Z")
DEVICE_MEMORY = {"DMABuf", "VAMemory", "HIP"}


def verify(record, expected_mode=None, expected_hashes=None):
    errors = []
    if not isinstance(record, dict):
        return ["evidence must be a JSON object"]
    if record.get("app_source") != "src/apps/sample_apps/deepstream-test3/deepstream_test3_app.c":
        errors.append("unmodified test3 source identity missing")
    mode = record.get("mode")
    if mode not in {"uri", "yml", "perf"}:
        errors.append("mode must be uri, yml, or perf")
    if expected_mode is not None and mode != expected_mode:
        errors.append("evidence mode does not match requested app mode")
    if mode == "perf":
        if record.get("app_exit_code") != 124 or record.get("aggregate_eos") is not False:
            errors.append("file-loop must be stopped by timeout without EOS")
    elif record.get("app_exit_code") != 0 or record.get("aggregate_eos") is not True:
        errors.append("URI/YAML must exit successfully at EOS")
    sources = record.get("sources")
    if not isinstance(sources, list) or len(sources) != len(EXPECTED):
        return errors + ["exactly two independent source records required"]
    seen = set()
    for source in sources:
        if not isinstance(source, dict):
            errors.append("source record must be an object")
            continue
        sid = source.get("id")
        if type(sid) is not int or sid not in EXPECTED or sid in seen:
            errors.append("source IDs must be distinct 0 and 1")
            continue
        seen.add(sid)
        frames, width, height = EXPECTED[sid]
        if source.get("width") != width or source.get("height") != height:
            errors.append(f"source {sid}: unexpected clip dimensions")
        count = source.get("frames")
        if type(count) is not int or (count <= frames if mode == "perf" else count != frames):
            errors.append(
                f"source {sid}: expected {'more than' if mode == 'perf' else 'exactly'} {frames} frames"
            )
        caps = source.get("caps")
        if not isinstance(caps, str) or "video/x-raw(memory:NVMM)" not in caps:
            errors.append(f"source {sid}: cb_newpad lacked memory:NVMM video caps")
        memory = source.get("memory")
        if (
            not isinstance(memory, str)
            or memory not in DEVICE_MEMORY
            or source.get("backing_verified") is not True
        ):
            errors.append(f"source {sid}: NVMM backing is not proven device/DMABuf memory")
        digest = source.get("clip_sha256")
        if not isinstance(digest, str) or not SHA256.fullmatch(digest):
            errors.append(f"source {sid}: generated clip SHA-256 missing")
        if expected_hashes is not None and digest != expected_hashes.get(sid):
            errors.append(f"source {sid}: evidence hash differs from generated clip")
    if seen != set(EXPECTED):
        errors.append("source IDs must cover 0 and 1")
    return errors


def main(argv):
    if len(argv) != 2:
        print("usage: verify_nvmm_evidence.py EVIDENCE.json", file=sys.stderr)
        return 2
    try:
        with open(argv[1], encoding="utf-8") as stream:
            record = json.load(stream)
    except (OSError, ValueError) as exc:
        print(f"FAIL: evidence unavailable: {exc}", file=sys.stderr)
        return 1
    errors = verify(record)
    for error in errors:
        print(f"FAIL: {error}", file=sys.stderr)
    if errors:
        return 1
    print("PASS: unmodified test3 NVMM caps and per-source frames")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
