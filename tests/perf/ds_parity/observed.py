#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run one benchmark command with PID-scoped resources and GPU telemetry."""

import argparse
import json
import subprocess
import time
from datetime import UTC, datetime
from pathlib import Path

from resources import snapshot
from run_benchmark import sha256, write_json
from run_e2e import telemetry


def execute(command, runtime, log, timeout, artifacts=()):
    outputs = {
        name: log.with_suffix(suffix)
        for name, suffix in (("resources", ".resources.jsonl"), ("telemetry", ".telemetry.jsonl"))
    }
    evidence = {
        "command": command,
        "started_utc": datetime.now(UTC).isoformat(),
        "artifacts_sha256": {str(p): sha256(p) for p in artifacts},
        "timeout": False,
    }
    with (
        log.open("w") as stream,
        outputs["resources"].open("w") as resources,
        outputs["telemetry"].open("w") as gpu,
    ):
        process = subprocess.Popen(command, stdout=stream, stderr=subprocess.STDOUT)
        evidence["pid"] = process.pid
        begin, tick = time.monotonic(), time.monotonic()
        try:
            while process.poll() is None:
                if time.monotonic() - begin >= timeout:
                    evidence["timeout"] = True
                    break
                sample = snapshot(process.pid)
                sample["monotonic_us"] = int(time.monotonic() * 1e6)
                resources.write(json.dumps(sample) + "\n")
                resources.flush()
                values = telemetry(runtime)
                values["monotonic_us"] = int(time.monotonic() * 1e6)
                gpu.write(json.dumps(values) + "\n")
                gpu.flush()
                tick += 1
                time.sleep(
                    max(0, min(tick - time.monotonic(), timeout - (time.monotonic() - begin)))
                )
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
        evidence["returncode"] = process.wait()
        evidence["wall_seconds"] = time.monotonic() - begin
    evidence["finished_utc"] = datetime.now(UTC).isoformat()
    evidence["artifacts_unchanged"] = all(
        digest is not None and sha256(p) == digest
        for p, digest in evidence["artifacts_sha256"].items()
    )
    evidence["files_sha256"] = {str(p): sha256(p) for p in (log, *outputs.values())}
    write_json(log.with_suffix(".execution.json"), evidence)
    return evidence


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", required=True, choices=("amd", "nvidia"))
    parser.add_argument("--log", required=True, type=Path)
    parser.add_argument("--timeout", required=True, type=float)
    parser.add_argument("--artifact", type=Path, action="append", default=[])
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not command or args.timeout <= 0:
        parser.error("command and positive timeout required")
    if any(not path.is_file() for path in args.artifact):
        parser.error("every declared artifact must exist")
    result = execute(command, args.runtime, args.log, args.timeout, args.artifact)
    raise SystemExit(
        result["returncode"] or (1 if result["timeout"] or not result["artifacts_unchanged"] else 0)
    )


if __name__ == "__main__":
    main()
