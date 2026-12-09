#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Use a completed CPU cohort's exact image and artifacts for memory stability."""

import argparse
import json
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--evidence", required=True, type=Path)
    p.add_argument("--cycles", type=int, default=2048)
    args = p.parse_args()
    evidence = args.evidence.resolve()
    image = json.loads((evidence / "IMAGE.json").read_text())["id"]
    command = [
        "docker",
        "run",
        "--rm",
        "--runtime=nvidia",
        "--gpus",
        "all",
        "--network=none",
        "--ulimit",
        "core=0",
        "--hostname",
        "interface-perf",
        "-v",
        f"{ROOT}:/repo:ro",
        "-v",
        f"{evidence}:/evidence",
        "-v",
        "/etc/machine-id:/host-machine-id:ro",
        "--entrypoint",
        "/usr/bin/python3",
        image,
        "/repo/tests/perf/interface_regression/memory.py",
        "--repo",
        "/repo",
        "--evidence",
        "/evidence",
        "--image-id",
        image,
        "--cycles",
        str(args.cycles),
    ]
    with (evidence / "memory-collection.log").open("x") as log:
        result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=False)
    raise SystemExit(result.returncode)


if __name__ == "__main__":
    main()
