#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Build and compare CPU clients against NVIDIA DeepStream in a pinned local image."""

import argparse
import json
import subprocess
import sys
from pathlib import Path

from collect_pair import validate_selection

ROOT = Path(__file__).resolve().parents[3]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--image", default="nvcr.io/nvidia/deepstream:9.1-triton-multiarch")
    p.add_argument("--output", required=True, type=Path)
    p.add_argument("--cpu", type=int)
    p.add_argument("--batch", type=int, default=256)
    p.add_argument("--only", action="append", default=[])
    args = p.parse_args()
    if not 1 <= args.batch <= 4096:
        p.error("batch must be 1..4096")
    validate_selection(
        args.only,
        {
            i["id"]
            for i in json.loads(
                (ROOT / "tests/perf/interface_regression/inventory.json").read_text()
            )["interfaces"]
        },
    )
    output = args.output.resolve()
    if output.exists():
        p.error("choose a fresh output directory")
    image = json.loads(
        subprocess.check_output(["docker", "image", "inspect", args.image], text=True)
    )[0]
    image_id = image["Id"]
    output.mkdir(parents=True)
    (output / "IMAGE.json").write_text(
        json.dumps(
            dict(id=image_id, requested=args.image, digests=image.get("RepoDigests", [])), indent=2
        )
        + "\n"
    )
    common = [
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
        f"{output}:/evidence",
        "-v",
        "/etc/machine-id:/host-machine-id:ro",
    ]
    with (output / "build.log").open("w") as log:
        subprocess.run(
            common
            + [
                "--entrypoint",
                "/bin/sh",
                image_id,
                "/repo/tests/perf/interface_regression/build_container.sh",
                "/repo",
                "/evidence/artifacts",
            ],
            stdout=log,
            stderr=subprocess.STDOUT,
            check=True,
        )
    command = common + [
        "--entrypoint",
        "/usr/bin/python3",
        image_id,
        "/repo/tests/perf/interface_regression/collect_pair.py",
        "--repo",
        "/repo",
        "--artifacts",
        "/evidence/artifacts",
        "--output",
        "/evidence/samples",
        "--image-id",
        image_id,
    ]
    command += ["--batch", str(args.batch)]
    for interface in args.only:
        command += ["--only", interface]
    if args.cpu is not None:
        command += ["--cpu", str(args.cpu)]
    with (output / "collection.log").open("w") as log:
        subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True)
    result = subprocess.run(
        [
            sys.executable,
            str(ROOT / "tests/perf/interface_regression/gate.py"),
            str(output / "samples/reference.json"),
            str(output / "samples/candidate.json"),
            "--inventory",
            str(ROOT / "tests/perf/interface_regression/inventory.json"),
            "--output",
            str(output / "REPORT.json"),
        ],
        check=False,
    )
    raise SystemExit(result.returncode)


if __name__ == "__main__":
    main()
